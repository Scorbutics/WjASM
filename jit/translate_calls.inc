// Part of bytecode_jit.cpp's Translator (included in the class): calls, and small callees in their caller's code.

  // A call whose target is known: r.a; the arguments are the stack's last ones.
  void invoke(const Insn& i, const St& pre, const std::vector<char>& post, const WjitInline& r) {
    if (pure_) { leave(); return; }
    if (m_.calls.on) { direct(i, pre, post, r); return; }
    size_t base = pre.stack.size() - i.pops.size();
    spill(pre.stack, base);
    get(P_FRAME); i32c(i.bci); i32c((int32_t) r.a);
    if (i.op == INVOKESTATIC) i32c(1); else read(pre.stack, (int) base);
    tos(pre.stack); call(m_.invoke); set(r_);
    unwound(R_INVOKE, i.bci, pre.locals, pre.stack, base, post);
    get(r_); u8(op::i32_eqz); open_if(); exc(i.bci); close();
    reload(post, base);
  }

  // ---- calls without the VM between (bytecode_jit.hpp, CALLS). thr_: the JavaThread; sp_: the frame's lowest address, from
  // which all of it is reached (below, at_below); fn_: the table index of what is called; r64_: what it answers.
  uint32_t thr_ = 0, sp_ = 0, fn_ = 0, r64_ = 0;
  uint32_t args_at_ = 0;  // and where its first argument is
  int slots_ = 0;        // its frame's monitors
  bool directs_ = false;  // it calls some
  void load(uint32_t offset) { mem(op::i32_load, 2, offset); }
  void store(uint32_t offset) { mem(op::i32_store, 2, offset); }
  // The thread: in a local, or AotFrame's first word. A callee in place has its root's.
  void thread() { if (root_->m_.calls.on) get(root_->thr_); else { get(P_FRAME); mem(op::i32_load, 2, 0); } }
  void set_how(int how) { get(P_ASYNC); i32c(how); store((uint32_t) m_.calls.a_how); }

  // Where the frame is; P_FRAME becomes the JitFrame. There is no P_SB.
  void enter() {
    const WjitCalls& c = m_.calls;
    sp_ = new_local(I32);
    thr_ = new_local(I32); fn_ = new_local(I32); r64_ = new_local(I64); args_at_ = new_local(I32); spill_id_ = new_local(I32);
    slots_ = c.is_sync;
    for (const Insn& i : insns_) slots_ += i.op == MONITORENTER;
    sb_at_ = 4 * c.stack_words; ist_at_ = sb_at_ + slots_ * c.monitor_size; frame_at_ = ist_at_ + c.frame_at;
    zero_at_ = ist_at_ + 4 + c.istate_size; locals_at_ = zero_at_ + 4 * (m_.max_locals - 1) + c.extra_size + 4;
    get(P_FRAME); set(thr_);
    get(P_LOCALS); i32c(locals_at_); u8(op::i32_sub); u8(op::local_tee); body_.u32(sp_);
    i32c(frame_at_); u8(op::i32_add); set(P_FRAME);
  }
  // Called for the first time: the frame, or WJIT_FULL. With calls.lazy only what the VM cannot tell later: the link to
  // the caller's, the monitors' objects, and the method's JitEntry plus 1 where the Method* goes. That odd word asks
  // for the rest, which every helper and stub writes before it looks (jit_ready, jit_frame.inline.hpp); most calls end
  // before one does. Without it, the frame as jit_enter makes it, but for what only the interpreter reads.
  void build_frame() {
    const WjitCalls& c = m_.calls;
    auto full = [&] { get(sp_); get(P_ASYNC); load((uint32_t) c.a_limit); u8(op::i32_lt_u); };
    auto null = [&] { get(P_LOCALS); load(0); u8(op::i32_eqz); };
    if (!m_.is_static) {
      full(); null(); u8(op::i32_or);
      open_if(); get(P_ASYNC); i32c(WJIT_NULL); i32c(WJIT_FULL); null(); u8(op::select); store((uint32_t) c.a_how); i64c(0); u8(op::return_); close();
    } else {
      full(); open_if(); set_how(WJIT_FULL); i64c(0); u8(op::return_); close();
    }
    auto put = [&](int offset, auto value) { get(sp_); value(); store((uint32_t) offset); };
    auto frame = [&](int offset, auto value) { put(frame_at_ + offset, value); };
    auto istate = [&](int offset, auto value) { put(ist_at_ + offset, value); };
    auto constant = [&](uint32_t v) { return [this, v] { i32c((int32_t) v); }; };
    auto address = [&](int at) { return [this, at] { below(0, at, 0); }; };
    for (int n = c.param_words; n < m_.max_locals; n++) {
      if (n + 1 < m_.max_locals) { uint32_t a = at_local(n, 'J'); i64c(0); mem(op::i64_store, 2, a); n++; }
      else { uint32_t a = at_local(n, 'A'); i32c(0); store(a); }
    }
    int zf = c.istate_size + 4;  // the ZeroFrame: its type below its link
    istate(zf, [&] { get(thr_); load((uint32_t) c.t_top_frame); });
    istate(zf - 4, constant(2));
    // No bcp and no stack yet, either way. Each call here and each helper sets them, before anything looks at the frame.
    if (c.lazy) istate(c.i_method, constant(c.entry + 1));
    else {
      frame(0, [&] { get(thr_); });  // the istate's thread
      frame(c.f_stack, [&] { get(thr_); i32c(c.t_stack); u8(op::i32_add); });
      frame(c.f_max_locals, constant((uint32_t) m_.max_locals));
      istate(c.i_locals, [&] { get(P_LOCALS); });
      istate(c.i_method, constant(c.method));
      istate(c.i_mirror, [&] { oop_at(c.mirror); });
      istate(c.i_self, address(ist_at_));
      istate(c.i_constants, constant(c.cache));
      istate(c.i_oop_temp, constant(0));
      istate(c.i_monitor_base, address(ist_at_));
      istate(c.i_stack_base, address(sb_at_));
      istate(c.i_stack_limit, [&] { get(sp_); i32c(4); u8(op::i32_sub); });
    }
    for (int n = 0; n < slots_; n++) put(sb_at_ + n * c.monitor_size + c.o_obj, constant(0));
    if (c.is_sync) put(sb_at_ + (slots_ - 1) * c.monitor_size + c.o_obj, [&] { if (m_.is_static) oop_at(c.mirror); else { get(P_LOCALS); load(0); } });
    top_frame();
  }
  // Its uncontended lock, by the leaf; and an `if` for what is left to the helper.
  void unless_leaf(int what) {
    if (m_.layout.locks) { get(P_FRAME); i32c(what); i32c(0); i32c(0); call(m_.vm_leaf); u8(op::i32_eqz); } else i32c(1);
    open_if();
  }
  // A synchronized method's lock, once its frame is there. It parks or throws as if before the first bytecode, where
  // the method's handlers do not reach. Only $spill is open.
  void lock_method() {
    int cur = cur_;
    cur_ = blocks_;
    unless_leaf(WJIT_LEAF_LOCK_METHOD);
    get(P_FRAME); i32c(0); i32c(WJIT_LOCK_METHOD); tos({}); call(m_.op); set(r_);
    unwound(R_LOCK, 0, {}, {}, 0, {});
    get(r_); u8(op::i32_eqz); open_if(); set_how(WJIT_THREW); i64c(0); u8(op::return_); close();
    close();
    cur_ = cur;
  }
  // A monitor to let go of on the way out: a synchronized method's own, or one that a monitorenter left locked.
  bool locks() const { return m_.calls.on && slots_ > 0; }
  void if_locked() {
    if (m_.calls.is_sync) { unless_leaf(WJIT_LEAF_UNLOCK_METHOD); return; }
    for (int n = 0; n < slots_; n++) { uint32_t a = at_below(0, sb_at_, 0); load(a + (uint32_t) (n * m_.calls.monitor_size + m_.calls.o_obj)); if (n) u8(op::i32_or); }
    open_if();
  }
  // Let go before a return: the result stays on the stack s, for a thread that parks there.
  void unlock_method(int bci, const std::vector<char>& s) {
    if_locked();
    get(P_FRAME); i32c(bci); i32c(WJIT_UNLOCK_METHOD); tos(s); call(m_.op); set(r_);
    unwound(R_UNLOCK, bci, {}, s, s.size(), s);
    get(r_); u8(op::i32_eqz); open_if(); set_how(WJIT_THREW); i64c(0); u8(op::return_); close();
    close();
  }
  // This frame is the thread's top one: on entry, and after a call. (Lazy: jit_ready says where the stack ends.)
  void top_frame() {
    const WjitCalls& c = m_.calls;
    get(thr_); below(0, zero_at_, 0); store((uint32_t) c.t_top_frame);
    if (!c.lazy) { get(thr_); get(sp_); store((uint32_t) c.t_sp); }
  }
  // An int result as the interpreter returns a narrower one.
  void narrow() {
    switch (m_.descriptor[m_.descriptor.find(')') + 1]) {
      case 'Z': i32c(1); u8(op::i32_and); break;
      case 'B': u8(op::i32_extend8_s); break;
      case 'C': i32c(0xffff); u8(op::i32_and); break;
      case 'S': u8(op::i32_extend16_s); break;
      default: break;
    }
  }
  // Out, the interpreter having finished the method: its result is where the first argument was.
  void finished() {
    if (!m_.calls.on || ret_ == 'V') i64c(0);
    else if (size_of(ret_) == 2) { get(P_LOCALS); i32c(4); u8(op::i32_sub); mem(op::i64_load, 2, 0); }
    else { get(P_LOCALS); load(0); u8(ret_ == 'I' ? op::i64_extend_i32_s : op::i64_extend_i32_u); }
    u8(op::return_);
  }
  // Out, with an exception pending.
  void threw() {
    if (locks()) {
      if_locked();
      get(P_FRAME); get(exc_bci_); i32c(WJIT_UNLOCK_METHOD); tos({}); call(m_.op); u8(op::drop);
      unwound(R_UNLOCK_THREW, 0, {}, {}, 0, {});
      close();
    }
    if (m_.calls.on) set_how(WJIT_THREW);
    i64c(0); u8(op::return_);
  }

  // fn_: how to call the method whose Method* is in ti_: its own function when this thread has it, else the stub.
  void function_of() {
    const WjitCalls& c = m_.calls;
    if (c.stats) { i32c(c.fn_stub); set(fn_); return; }
    get(ti_); load((uint32_t) c.m_entry); set(tk_);
    get(tk_); load((uint32_t) c.e_fn); i32c(c.fn_stub);
    get(tk_); load((uint32_t) c.e_need); get(P_ASYNC); load((uint32_t) c.a_seen); u8(op::i32_le_u);
    u8(op::select); set(fn_);
  }
  void direct(const Insn& i, const St& pre, const std::vector<char>& post, const WjitInline& r) {
    const WjitCalls& c = m_.calls;
    directs_ = true;
    size_t base = pre.stack.size() - i.pops.size();
    spill(pre.stack, base);
    int first = 4 * (words(pre.stack, base) + 1);  // the first argument, the callee's local 0, is there below P_SB
    auto locals = [&] { below(0, sb_at_, first); };
    { uint32_t a = at_below(0, ist_at_, 0); i32c((int32_t) c.code + i.bci); store(a + (uint32_t) c.i_bcp); }
    if (r.kind == WJIT_ADAPTER && r.c != 0) { St s = pre; s.stack.push_back('A'); uint32_t a = at_stack(s.stack, (int) s.stack.size() - 1); oop_at(r.c); load(r.b); store(a); }
    { uint32_t a = at_below(0, ist_at_, 0);
      below(0, sb_at_, 4 * (words(pre.stack, pre.stack.size()) + (r.kind == WJIT_ADAPTER && r.c != 0 ? 2 : 1)));
      store(a + (uint32_t) c.i_stack); }
    bool known = r.kind != WJIT_INTERFACE && r.kind != WJIT_LINK && (r.a & 1) == 0;
    if (known) {
      i32c((int32_t) r.a); set(ti_);
      if (c.stats || (r.fn == 0 && r.a != c.method)) function_of();
      else {
        if (r.fn != 0) i32c((int32_t) r.fn); else { i32c((int32_t) c.entry); load((uint32_t) c.e_fn); }  // itself: not known yet
        set(fn_);
      }
      // A null receiver is the callee's to find: WJIT_NULL.
    } else if (r.kind == WJIT_LINK) {
      link(r, pre.stack, locals);
    } else {
      u8(op::block); u8(op::void_);
      i32c(c.fn_npe); set(fn_);
      locals(); load(0); set(ta_);
      get(ta_); u8(op::i32_eqz); u8(op::br_if); body_.u32(0);
      klass_of(ta_); set(tk_);
      if (r.kind == WJIT_INTERFACE) {
        i32c(c.fn_interface); set(fn_);
        get(tk_); i32c(4); u8(op::i32_shr_u); i32c((int32_t) r.b); u8(op::i32_xor); i32c(c.interface_mask); u8(op::i32_and);
        i32c(2); u8(op::i32_shl); load(c.interfaces); set(ta_);
        get(ta_); load(0); get(tk_); u8(op::i32_xor); get(ta_); load(4); i32c((int32_t) r.a); u8(op::i32_xor); u8(op::i32_or);
        u8(op::br_if); body_.u32(0);
        get(ta_); load(8); set(ti_);
      } else {
        get(tk_); load(r.a - 1); set(ti_);
      }
      function_of();
      u8(op::end);
    }
    get(thr_); locals(); u8(op::local_tee); body_.u32(args_at_); get(P_POLL); get(ti_); get(P_ASYNC); get(fn_);
    u8(op::call_indirect); body_.u32(m_.fn_type); body_.u32(0);
    kept_.clear();
    if (i.push) set(r64_); else u8(op::drop);
    get(P_ASYNC); mem(op::i64_load, 3, 0); u8(op::i64_eqz); u8(op::i32_eqz);  // the Asyncify state, and how
    open_if();
    i32c(site_of(R_DIRECT, i.bci, pre.locals, pre.stack, base, post)); set(spill_id_);
    exc(i.bci);
    close();
    top_frame();
    if (!i.push) return;
    get(r64_);
    switch (i.push) {
      case 'J': break;
      case 'D': u8(op::f64_reinterpret_i64); break;
      case 'F': u8(op::i32_wrap_i64); u8(op::f32_reinterpret_i32); break;
      default: u8(op::i32_wrap_i64); break;
    }
    write(post, (int) post.size() - 1);
  }
  // A method handle's intrinsic: ti_ the method it ends in, as jit_handle_target finds it. A null anywhere is
  // left to the VM's own, through the stub. The argument they pop, the MemberName, is the last: the others stay.
  template <typename L> void link(const WjitInline& r, const std::vector<char>& s, L locals) {
    const WjitCalls& c = m_.calls;
    i32c((int32_t) r.a); set(ti_);
    i32c(c.fn_stub); set(fn_);
    u8(op::block); u8(op::void_);
    auto unless_null = [&](uint32_t l) { get(l); u8(op::i32_eqz); u8(op::br_if); body_.u32(0); };
    if (r.b == WJIT_INVOKE_BASIC) {
      locals(); load(0); set(ta_);
      unless_null(ta_);
      get(ta_); load((uint32_t) c.h_form); load((uint32_t) c.h_vmentry); set(ta_);
    } else {
      read(s, (int) s.size() - 1); set(ta_);
      unless_null(ta_);
    }
    if (r.b == WJIT_LINK_VIRTUAL) {
      locals(); load(0); set(tk_);
      unless_null(tk_);
      klass_of(tk_); get(ta_); load((uint32_t) c.h_vmindex); i32c(c.vtable_entry); u8(op::i32_mul); u8(op::i32_add); load((uint32_t) c.k_vtable); set(ti_);
    } else {
      get(ta_); load((uint32_t) c.h_method); load((uint32_t) c.h_vmtarget); set(ti_);
    }
    function_of();
    u8(op::end);
  }
  // The exception block's start: a direct call may have ended there because the thread parks, or without a frame for the
  // callee (no room, or no receiver), which this method then throws for (jit_throw).
  void after_direct() {
    get(P_ASYNC); load(0); open_if(); get(args_at_); set(exc_bci_); to_spill(); close();  // the callee's frame stays the top one
    i32c(0); set(fn_);  // to rewind: not a call, but what follows
    get(P_FRAME); get(exc_bci_); i32c(4); i32c(0); i32c(0); i32c(0); call(m_.throw_);
    get(P_ASYNC); load(0); open_if(); to_spill(); close();
  }
  // Rewinding: the function it was in, given the same locals (all a compiled one needs, and Asyncify restores the
  // VM's own); its answer goes to jit_resume in the JitFrame.
  void rewind_direct() {
    const WjitCalls& c = m_.calls;
    get(P_FRAME); load((uint32_t) c.f_fn); set(fn_);
    get(fn_);
    open_if();
    get(thr_); get(P_FRAME); load((uint32_t) m_.layout.resume_bci); get(P_POLL); i32c(0); get(P_ASYNC); get(fn_);
    u8(op::call_indirect); body_.u32(m_.fn_type); body_.u32(0); set(r64_);
    get(P_ASYNC); load(0); open_if(); i64c(0); u8(op::return_); close();  // parks again, the same way
    get(P_FRAME); get(r64_); mem(op::i64_store, 2, (uint32_t) m_.layout.resume_bci);
    otherwise();
    get(P_FRAME); i32c(0); i32c(0); i32c(0); i32c(0); i32c(0); call(m_.throw_);
    close();
  }
  // ---- a callee in place of its call (bytecode_jit.hpp). Labels are known by their level: how many are open
  // inside them, from the call in the root.
  void br_level(int level) { u8(op::br); body_.u32((uint32_t) (base_ + open_ + nest_ - level)); }
  void fail() { if (dirty_) refuse_ = true; br_level(fail_level_); }  // the real call does it
  void leave() { if (nest_ > 0) fail(); else refuse_ = true; }    // the uncommon case of something; or all of it
  // A callee may write what others see once nothing on the way to its end needs the real call, which would do it
  // again: dirty_ is whether the path here has written, and fail() then gives the callee up.
  bool dirty_ = false, dirty_end_ = false;  // dirty_end_: some return's
  std::set<int> dirty_at_;                  // branch targets reached so
  bool receiver_ = false;                   // the object of the instruction being compiled is `this`: not null
  // How many of the stack's last entries the instruction takes, or writes below what it adds; many: not looked into.
  static size_t takes(const Insn& q) {
    const int o = q.op;
    if (o >= INVOKEVIRTUAL && o <= INVOKEDYNAMIC) return q.pops.size();
    if (o <= ALOAD || (o >= 26 && o <= 45) || o == DUP || o == IINC || o == GETSTATIC || o == NEW) return 0;  // constants, loads
    if (o >= 46 && o <= 53) return 2;                                              // from an array
    if ((o >= 54 && o <= 78) || o == POP || o == PUTSTATIC || o == GETFIELD) return 1;  // stores to locals
    if ((o >= 96 && o <= 115) || (o >= 120 && o <= 131) || (o >= 148 && o <= 152)) return 2;  // of two operands
    if ((o >= 116 && o <= 119) || (o >= 133 && o <= 147)) return 1;                // negations, conversions
    if (o == NEWARRAY || o == ANEWARRAY || o == ARRAYLENGTH || o == CHECKCAST || o == INSTANCEOF) return 1;
    if (o >= 79 && o <= 86) return 3;                                              // to an array
    if (o == PUTFIELD) return 2;
    return 1000;
  }
  // Whether the stack's entry idx at i is `this`: pushed by an aload_0 since which no path joined and nothing took
  // or wrote that entry (as `this.next` does, whose value may be null), in a method that never stores to local 0.
  bool is_this(const Insn& i, int idx) const {
    if (!pure_ || m_.is_static || idx < 0) return false;
    for (const Insn& x : insns_) if (x.op == ASTORE && x.a == 0) return false;
    for (size_t x = at_.at(i.bci); x-- > 0;) {
      const Insn& q = insns_[x];
      if (!pre_.count(q.bci) || level_of_.count(insns_[x + 1].bci) || ends_flow(q.op)) return false;
      size_t deep = pre_.at(q.bci).stack.size();
      if (deep == (size_t) idx) return q.op == ALOAD && q.a == 0;
      if (deep < (size_t) idx + 1 + takes(q)) return false;
    }
    return false;
  }
  // The code from i on runs straight to an athrow: a path to leave to the real call.
  bool throws(const Insn& i) const {
    for (size_t x = at_.at(i.bci); x < insns_.size(); x++) {
      if (insns_[x].op == ATHROW) return true;
      if (ends_flow(insns_[x].op) || is_branch(insns_[x].op)) return false;
    }
    return false;
  }

  // What a callee given up has left, undone: all it changes but its own Translator is the caller's code and the
  // root's locals. V8's baseline compiler keeps every local in the machine frame, used or not: left there, a deep
  // recursion ends at V8's limit before it does at Zero's. refused_ and site_bytes_ stay on purpose: the one
  // is what was learnt, the other bounds the work of trying. Types and imports are the module's, declared before.
  struct Mark { size_t code, locals; Kept kept; std::vector<Arm> arms; bool dead; };
  Mark mark() const { return {body_.b.size(), root_->locals_.size(), kept_, arms_, dead_}; }
  bool give_up(const Mark& m) {
    body_.b.resize(m.code);
    root_->locals_.resize(m.locals);
    kept_ = m.kept; arms_ = m.arms; dead_ = m.dead;
    if (!pure_) for (auto* names : {&stack_of_, &local_of_})
      for (auto it = names->begin(); it != names->end();) it = it->second >= type_.params.size() + m.locals ? names->erase(it) : std::next(it);
    std::map<std::pair<std::pair<int, int>, std::pair<int, char>>, uint32_t>& pool = root_->pool_;
    for (auto it = pool.begin(); it != pool.end();) it = it->second >= root_->type_.params.size() + m.locals ? pool.erase(it) : std::next(it);
    return false;
  }

  // The call i, its target r.m's own code in place; false: nothing emitted.
  bool in_caller(const Insn& i, const St& pre, const std::vector<char>& post, const WjitInline& r) {
    if (!m_.callee || r.m == 0 || root_->refused_.count(r.m)) return false;
    const Mark before = mark();
    uint32_t res = 0;
    if (pure_) {
      u8(op::block); u8(op::void_);
      int level = base_ + open_ + nest_ + 1;
      if (!callee(i, pre, r, level, fail_level_, level, res)) return give_up(before);
      u8(op::end);
      if (i.push) { get(res); write(post, (int) post.size() - 1); }
      return true;
    }
    site_bytes_ = 0;
    for (int k = 0; k < 3; k++) { u8(op::block); u8(op::void_); }  // 1 the end, 2 returned, 3 the real call
    if (!callee(i, pre, r, 3, 3, 2, res)) return give_up(before);
    inlined_bytes_ += site_bytes_;
    Kept kept = kept_;  // the callee in place takes nothing from it: the real call loads it again
    u8(op::end);
    nest_ += 2;
    kept_ = kept;
    invoke(i, pre, post, r);
    int top = (int) post.size() - 1;  // the answer: a helper leaves it in the frame alone
    if (m_.layout.keep_refs && i.push == 'A' && !kept_.count({false, top})) { mem(op::i32_load, 2, at_stack(post, top)); set(slot(top, 'A')); }
    for (auto it = kept.begin(); it != kept.end();) {
      bool stays = it->first ? pre.locals[(size_t) it->second] == 'A' : it->second < (int) (pre.stack.size() - i.pops.size());
      if (!stays) { it = kept.erase(it); continue; }
      mem(op::i32_load, 2, it->first ? at_local(it->second, 'A') : at_stack(pre.stack, it->second));
      set(it->first ? local(it->second, 'A') : slot(it->second, 'A'));
      ++it;
    }
    nest_ -= 2;
    u8(op::br); body_.u32(1);
    u8(op::end);
    if (i.push) { get(res); write(post, (int) post.size() - 1); }
    u8(op::end);
    if (i.push == 'A') kept.insert({false, (int) post.size() - 1});
    if (m_.layout.keep_refs) kept_ = kept;
    return true;
  }
  bool callee(const Insn& i, const St& pre, const WjitInline& r, int base, int fail, int done, uint32_t& res) {
    std::shared_ptr<MethodIn> in = m_.callee(r.m);
    if (!in) { root_->refused_.insert(r.m); return false; }
    Translator& root = *root_;
    if (depth_ >= max_depth || root.site_bytes_ + in->code_length > (in->hot ? max_hot_site_bytes : max_site_bytes) || root.inlined_bytes_ + root.site_bytes_ > max_inlined_bytes) {
      root.over_budget_ = true;
      return false;
    }
    root.site_bytes_ += in->code_length;
    bool over = root.over_budget_;
    root.over_budget_ = false;
    Translator sub(*in);
    sub.pure_ = true;
    sub.dirty_ = dirty_;
    sub.root_ = root_;
    sub.depth_ = depth_ + 1;
    sub.base_ = base; sub.fail_level_ = fail; sub.done_level_ = done;
    sub.ta_ = ta_; sub.ti_ = ti_; sub.tw_ = tw_; sub.tk_ = tk_; sub.r_ = r_;
    std::string why;
    bool ok = in->handlers.empty() && sub.decode(why) && sub.signature(why) && sub.args_ == i.pops &&
              (sub.ret_ == 'V' ? 0 : sub.ret_) == i.push && (((r.a & 1) == 0 && r.k == 0) || i.op == INVOKESTATIC || m_.layout.klass >= 0) &&
              sub.infer(why);
    if (ok) {
      sub.result_ = i.push ? sub.pooled(3, 0, i.push) : 0;
      int at = (int) (pre.stack.size() - i.pops.size()), n = 0;
      for (size_t j = 0; j < i.pops.size(); j++) {
        read(pre.stack, at + (int) j); set(sub.local(n, i.pops[j]));
        n += size_of(i.pops[j]);
      }
      if (i.op != INVOKESTATIC) {
        bool known = is_this(i, at);
        if (dirty_ && (!known || (r.a & 1) || r.k != 0)) return false;
        if (!known) { get(sub.local(0, 'A')); u8(op::i32_eqz); u8(op::br_if); body_.u32((uint32_t) (base - fail)); }
        if (r.k != 0) {  // the receiver's class is the usual one
          klass_of(sub.local(0, 'A')); i32c((int32_t) r.k); u8(op::i32_ne);
          u8(op::br_if); body_.u32((uint32_t) (base - fail));
        } else if (r.a & 1) {  // the receiver's method is the expected one
          klass_of(sub.local(0, 'A')); mem(op::i32_load, 2, r.a - 1); i32c((int32_t) r.m); u8(op::i32_ne);
          u8(op::br_if); body_.u32((uint32_t) (base - fail));
        }
      }
      ok = sub.pure();
    }
    if (!ok && !root.over_budget_ && !dirty_) { root.refused_.insert(r.m); if (root.m_.refused) root.m_.refused(r.m); }
    root.over_budget_ = root.over_budget_ || over;
    if (!ok) return false;
    body_.bytes(sub.body_);
    res = sub.result_;
    dirty_ = pure_ && sub.dirty_end_;
    return true;
  }
  // A callee's code: forward branches only, as blocks that end at their targets.
  bool pure() {
    std::set<int> to;
    for (const Insn& i : insns_) {
      if (!pre_.count(i.bci)) continue;
      // A loop's next round is left to the real call, as what is rare is: many end before one, or are on a rare path.
      for (int t : targets(i)) { if (t > i.bci) to.insert(t); else if (!m_.hot) return false; }
    }
    open_ = (int) to.size();
    int level = base_ + open_;
    for (int t : to) { level_of_[t] = level--; u8(op::block); u8(op::void_); }
    for (const Insn& i : insns_) {
      if (to.count(i.bci)) { if (live_) commit(); held_.clear(); u8(op::end); open_--;
        if (reached_.count(i.bci)) { dirty_ = (live_ && dirty_) || dirty_at_.count(i.bci); live_ = true; }
      }
      if (!live_ || !pre_.count(i.bci)) continue;
      if (!pure_insn(i) || refuse_ || nest_ != 0) return false;
      if (dirty_) for (int t : targets(i)) if (t > i.bci) dirty_at_.insert(t);
    }
    u8(op::unreachable);
    return returned_;
  }
  // An intrinsic with an effect others see.
  static bool writes(const WjitInline& r) {
    return r.b == WJIT_I_STORE || (r.b >= WJIT_I_CAS && r.b <= WJIT_I_GET_SET) || r.b == WJIT_I_PUT_CHAR ||
           (r.b == WJIT_I_LEAF && (r.d & WJIT_LEAF_WRITES));
  }
  // Fields' writes are held back, their object and value in locals, while what follows is straight-line and touches neither
  // them nor what orders memory: it may then still leave to the real call (an iterator's next, which moves its cursor and
  // then loads the element). The order among them stays, and nobody else can tell.
  struct Held { uint32_t object, value; int offset; char type; };
  std::vector<Held> held_;
  void commit() {
    for (const Held& h : held_) {
      if (is_ref(h.type)) {
        get(h.object); i32c(h.offset); u8(op::i32_add); set(ta_);
        get(ta_); get(h.value); mem(op::i32_store, 2, 0);
        card_mark(ta_);
      } else { get(h.object); get(h.value); if (h.type == 'Z') { i32c(1); u8(op::i32_and); } field_access(h.type, h.offset, true); }
      dirty_ = true;
    }
    held_.clear();
  }
  bool hold(const Insn& i, const St& pre) {
    if (!m_.layout.callee_writes || i.foff < 0 || (is_ref(i.ft) && m_.layout.card_shift == 0)) return false;
    int d = (int) pre.stack.size(), n = (int) held_.size();
    char k = pre.stack[(size_t) d - 1];
    Held h{pooled(4, n, 'A'), pooled(5, n, k), i.foff, i.ft};
    read(pre.stack, d - 2); set(h.object);
    receiver_ = is_this(i, d - 2);
    null_check(i.bci, h.object, pre.stack);
    receiver_ = false;
    read(pre.stack, d - 1); set(h.value);
    held_.push_back(h);
    return true;
  }
  static bool quiet(int o) { return (o <= DCMPG && (o < IASTORE || o > SASTORE)) || o == ARRAYLENGTH || o == CHECKCAST || o == INSTANCEOF; }
  bool pure_insn(const Insn& i) {
    const St& pre = pre_.at(i.bci);
    receiver_ = false;
    auto cold = [&] { fail(); live_ = false; return true; };
    auto stop = [&] { return throws(i) ? cold() : false; };
    WjitInline r{};
    auto resolved = [&] { return m_.resolved && m_.resolved(i.bci, r) ? r.kind : 0; };
    std::string why;
    uint8_t o = i.op;
    // A bytecode that writes: its checks first, then it is done.
    auto store = [&] {
      if (!m_.layout.callee_writes) return stop();
      if (!insn(i, why)) return false;
      dirty_ = true;
      return true;
    };
    switch (o) {
      case ATHROW: return cold();
      case IRETURN: case LRETURN: case FRETURN: case DRETURN: case ARETURN: {
        read(pre.stack, (int) pre.stack.size() - 1);
        // As jit_run gives the caller a result of the narrow types.
        switch (m_.descriptor[m_.descriptor.find(')') + 1]) {
          case 'Z': i32c(1); u8(op::i32_and); break;
          case 'B': u8(op::i32_extend8_s); break;
          case 'C': i32c(0xffff); u8(op::i32_and); break;
          case 'S': u8(op::i32_extend16_s); break;
          default: break;
        }
        set(result_);
      }
      [[fallthrough]];
      case RETURN: commit(); if (o == RETURN && m_.fence_on_return) publish();
        dirty_end_ = dirty_end_ || dirty_; br_level(done_level_); live_ = false; returned_ = true; return true;
      case IASTORE: case LASTORE: case FASTORE: case DASTORE: case AASTORE: case BASTORE: case CASTORE: case SASTORE: commit(); return store();
      case PUTFIELD: case PUTSTATIC: {
        int k = o == PUTFIELD && i.foff >= 0 ? WJIT_STATIC : resolved();
        if (k == WJIT_COLD) return cold();
        if (k != WJIT_STATIC && k != WJIT_VOLATILE) return stop();
        if (o == PUTFIELD && k == WJIT_STATIC && hold(i, pre)) return true;
        commit();
        receiver_ = o == PUTFIELD && is_this(i, (int) pre.stack.size() - 2);
        bool ok = store();
        receiver_ = false;
        return ok;
      }
      // What allocates or locks.
      case NEWARRAY: case ANEWARRAY: case MULTIANEWARRAY: case MONITORENTER: case MONITOREXIT: return stop();
      case NEW: case INVOKEDYNAMIC:
        return resolved() == WJIT_COLD ? cold() : stop();
      case GETFIELD:
        for (const Held& h : held_) if (i.foff < 0 || h.offset == i.foff) { commit(); break; }
        if (i.foff >= 0) {
          receiver_ = is_this(i, (int) pre.stack.size() - 1);
          bool ok = insn(i, why);
          receiver_ = false;
          return ok;
        }
        return resolved() == WJIT_COLD ? cold() : r.kind == WJIT_VOLATILE ? insn(i, why) : stop();
      case GETSTATIC: {
        int k = resolved();
        if (k == WJIT_VOLATILE) commit();
        return k == WJIT_STATIC || k == WJIT_VOLATILE ? insn(i, why) : k == WJIT_COLD ? cold() : stop();
      }
      case LDC: case LDC_W: {
        char k; int64_t v;
        if (!m_.constant(i.bci, k, v)) return false;
        if (k != 'A') return insn(i, why);
        int how = resolved();
        return how == WJIT_ELEMENT || how == WJIT_MIRROR ? insn(i, why) : how == WJIT_COLD ? cold() : stop();
      }
      case CHECKCAST: case INSTANCEOF: {  // an instanceof the two loads do not settle would often end in the real call
        int k = resolved();
        if (k == WJIT_COLD) return cold();
        return k == WJIT_CLASS && (o == CHECKCAST || r.c || r.m) ? insn(i, why) : stop();
      }
      case INVOKEVIRTUAL: case INVOKESPECIAL: case INVOKESTATIC: case INVOKEINTERFACE: {
        int k = resolved();
        if (k == 0) return stop();
        if (k == WJIT_COLD) return cold();
        commit();
        if (k == WJIT_INTRINSIC && writes(r)) return store();
        if (k == WJIT_INTERFACE ? r.m == 0 : o == INVOKEINTERFACE && k != WJIT_CALL) return r.rare ? cold() : stop();
        if (k != WJIT_CALL && k != WJIT_INTERFACE) return insn(i, why);
        St after = pre;
        if (!effect(i, after, why)) return false;
        return in_caller(i, pre, after.stack, r) ? true : r.rare ? cold() : stop();
      }
      default: if (!quiet(o)) commit(); return insn(i, why);
    }
  }

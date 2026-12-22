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

  // ---- calls without the VM between (bytecode_jit.hpp, CALLS). thr_: the JavaThread; ist_: this frame's
  // BytecodeInterpreter; fn_: the table index of what is called; r64_: what it answers.
  // zero_, sp_: what the thread's top frame and stack pointer are in this method.
  uint32_t zero_ = 0, sp_ = 0;
  uint32_t thr_ = 0, ist_ = 0, fn_ = 0, r64_ = 0;
  uint32_t args_at_ = 0;  // and where its first argument is
  int slots_ = 0;        // its frame's monitors
  bool directs_ = false;  // it calls some
  void load(uint32_t offset) { mem(op::i32_load, 2, offset); }
  void store(uint32_t offset) { mem(op::i32_store, 2, offset); }
  void set_how(int how) { get(P_ASYNC); i32c(how); store((uint32_t) m_.calls.a_how); }

  // The parameters as the rest of the code knows them: P_FRAME the JitFrame, P_SB the expression stack's base.
  void enter() {
    const WjitCalls& c = m_.calls;
    zero_ = new_local(I32); sp_ = new_local(I32);
    thr_ = new_local(I32); ist_ = new_local(I32); fn_ = new_local(I32); r64_ = new_local(I64); args_at_ = new_local(I32); spill_id_ = new_local(I32);
    slots_ = c.is_sync;
    for (const Insn& i : insns_) slots_ += i.op == MONITORENTER;
    one_base_ = (c.compact & WJIT_ONE_BASE) != 0;
    sb_at_ = 4 * c.stack_words; ist_at_ = sb_at_ + slots_ * c.monitor_size; frame_at_ = ist_at_ + c.frame_at;
    zero_at_ = ist_at_ + 4 + c.istate_size; locals_at_ = zero_at_ + 4 * (m_.max_locals - 1) + c.extra_size + 4;
    get(P_FRAME); set(thr_);
    if (one_base_) {
      get(P_LOCALS); i32c(locals_at_); u8(op::i32_sub); u8(op::local_tee); body_.u32(sp_);
      i32c(frame_at_); u8(op::i32_add); set(P_FRAME);
      return;
    }
    get(P_LOCALS); i32c(4 * (m_.max_locals - 1) + c.extra_size + 4); u8(op::i32_sub); set(zero_);
    get(zero_); i32c(4 + c.istate_size); u8(op::i32_sub); set(ist_);
    get(ist_); i32c(c.frame_at); u8(op::i32_add); set(P_FRAME);
    get(ist_);
    if (slots_) { i32c(slots_ * c.monitor_size); u8(op::i32_sub); }
    u8(op::local_tee); body_.u32(P_SB); i32c(4 * c.stack_words); u8(op::i32_sub); set(sp_);
  }
  // Called for the first time: the frame, as jit_enter makes it, but for what only the interpreter reads
  // (jit_complete), and in one pass; or WJIT_FULL.
  void build_frame() {
    const WjitCalls& c = m_.calls;
    if (c.compact & WJIT_COMPACT_FRAME) {
      i32c((int32_t) c.entry); get(thr_); get(P_LOCALS); get(P_ASYNC); call(m_.frame); u8(op::i32_eqz);
      open_if(); i64c(0); u8(op::return_); close();
      return;
    }
    auto full = [&] { get(sp_); get(P_ASYNC); load((uint32_t) c.a_limit); u8(op::i32_lt_u); };
    auto null = [&] { get(P_LOCALS); load(0); u8(op::i32_eqz); };
    if (one_base_ && !m_.is_static) {
      full(); null(); u8(op::i32_or);
      open_if(); get(P_ASYNC); i32c(WJIT_NULL); i32c(WJIT_FULL); null(); u8(op::select); store((uint32_t) c.a_how); i64c(0); u8(op::return_); close();
    } else {
      if (!m_.is_static) { null(); open_if(); set_how(WJIT_NULL); i64c(0); u8(op::return_); close(); }
      full(); open_if(); set_how(WJIT_FULL); i64c(0); u8(op::return_); close();
    }
    auto put = [&](uint32_t base, int at, int offset, auto value) {
      if (one_base_) { get(sp_); offset += at; } else get(base);
      value(); store((uint32_t) offset);
    };
    auto frame = [&](int offset, auto value) { put(P_FRAME, frame_at_, offset, value); };
    auto istate = [&](int offset, auto value) { put(ist_, ist_at_, offset, value); };
    auto constant = [&](uint32_t v) { return [this, v] { i32c((int32_t) v); }; };
    auto address = [&](uint32_t base, int at, int off) { return [this, base, at, off] { below(base, at, off); }; };
    for (int n = c.param_words; n < m_.max_locals; n++) {
      if (n + 1 < m_.max_locals) { uint32_t a = at_local(n, 'J'); i64c(0); mem(op::i64_store, 2, a); n++; }
      else { uint32_t a = at_local(n, 'A'); i32c(0); store(a); }
    }
    frame(0, [&] { get(thr_); });  // the istate's thread
    frame(c.f_stack, [&] { get(thr_); i32c(c.t_stack); u8(op::i32_add); });
    frame(c.f_max_locals, constant((uint32_t) m_.max_locals));
    int zf = c.istate_size + 4;  // the ZeroFrame: its type below its link
    istate(zf, [&] { get(thr_); load((uint32_t) c.t_top_frame); });
    istate(zf - 4, constant(2));
    istate(c.i_locals, [&] { get(P_LOCALS); });
    istate(c.i_method, constant(c.method));
    istate(c.i_mirror, [&] { oop_at(c.mirror); });
    istate(c.i_self, address(ist_, ist_at_, 0));
    // One base: no bcp and no stack yet. Each call here and each helper sets them, before anything looks at the frame.
    if (!one_base_) istate(c.i_bcp, constant(c.code));
    istate(c.i_constants, constant(c.cache));
    istate(c.i_oop_temp, constant(0));
    istate(c.i_monitor_base, address(ist_, ist_at_, 0));
    istate(c.i_stack_base, address(P_SB, sb_at_, 0));
    if (!one_base_) istate(c.i_stack, address(P_SB, sb_at_, 4));
    istate(c.i_stack_limit, [&] { get(sp_); i32c(4); u8(op::i32_sub); });
    for (int n = 0; n < slots_; n++) put(P_SB, sb_at_, n * c.monitor_size + c.o_obj, constant(0));
    if (c.is_sync) put(P_SB, sb_at_, (slots_ - 1) * c.monitor_size + c.o_obj, [&] { if (m_.is_static) oop_at(c.mirror); else { get(P_LOCALS); load(0); } });
    top_frame();
  }
  // A synchronized method's lock, once its frame is there. It parks or throws as if before the first bytecode, where
  // the method's handlers do not reach. Only $spill is open.
  void lock_method() {
    int cur = cur_;
    cur_ = blocks_;
    get(P_FRAME); i32c(0); i32c(WJIT_LOCK_METHOD); tos({}); call(m_.op); set(r_);
    unwound(R_LOCK, 0, {}, {}, 0, {});
    get(r_); u8(op::i32_eqz); open_if(); set_how(WJIT_THREW); i64c(0); u8(op::return_); close();
    cur_ = cur;
  }
  // A monitor to let go of on the way out: a synchronized method's own, or one that a monitorenter left locked.
  bool locks() const { return m_.calls.on && slots_ > 0; }
  void if_locked() {
    if (m_.calls.is_sync) { i32c(1); open_if(); return; }
    for (int n = 0; n < slots_; n++) { uint32_t a = at_below(P_SB, sb_at_, 0); load(a + (uint32_t) (n * m_.calls.monitor_size + m_.calls.o_obj)); if (n) u8(op::i32_or); }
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
  // This frame is the thread's top one: on entry, and after a call.
  void top_frame() {
    const WjitCalls& c = m_.calls;
    get(thr_); below(zero_, zero_at_, 0); store((uint32_t) c.t_top_frame);
    get(thr_); get(sp_); store((uint32_t) c.t_sp);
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
  // Between a branch back and its target: likely to run more than once a call.
  bool in_loop(int bci) const {
    for (const Insn& i : insns_) for (int t : targets(i)) if (t <= bci && bci <= i.bci) return true;
    return false;
  }
  void direct(const Insn& i, const St& pre, const std::vector<char>& post, const WjitInline& r) {
    const WjitCalls& c = m_.calls;
    directs_ = true;
    size_t base = pre.stack.size() - i.pops.size();
    spill(pre.stack, base);
    int first = 4 * (words(pre.stack, base) + 1);  // the first argument, the callee's local 0, is there below P_SB
    auto locals = [&] { below(P_SB, sb_at_, first); };
    { uint32_t a = at_below(ist_, ist_at_, 0); i32c((int32_t) c.code + i.bci); store(a + (uint32_t) c.i_bcp); }
    if (r.kind == WJIT_ADAPTER && r.c != 0) { St s = pre; s.stack.push_back('A'); uint32_t a = at_stack(s.stack, (int) s.stack.size() - 1); oop_at(r.c); load(r.b); store(a); }
    { uint32_t a = at_below(ist_, ist_at_, 0);
      below(P_SB, sb_at_, 4 * (words(pre.stack, pre.stack.size()) + (r.kind == WJIT_ADAPTER && r.c != 0 ? 2 : 1)));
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
    } else if ((c.compact & (r.kind == WJIT_INTERFACE ? WJIT_COMPACT_INTERFACE : WJIT_COMPACT_VIRTUAL)) && !((c.compact & WJIT_IN_PLACE_IN_LOOPS) && in_loop(i.bci))) {
      locals(); load(0); i32c((int32_t) (r.kind == WJIT_INTERFACE ? r.a : r.a - 1)); get(P_ASYNC);
      call(r.kind == WJIT_INTERFACE ? m_.interface : m_.virtual_); u8(op::local_tee); body_.u32(r64_);
      u8(op::i32_wrap_i64); set(ti_);
      get(r64_); i64c(32); u8(op::i64_shr_u); u8(op::i32_wrap_i64); set(fn_);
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
  void fail() { br_level(fail_level_); }                          // the real call does it
  void leave() { if (nest_ > 0) fail(); else refuse_ = true; }    // the uncommon case of something; or all of it
  // The code from i on runs straight to an athrow: a path to leave to the real call.
  bool throws(const Insn& i) const {
    for (size_t x = at_.at(i.bci); x < insns_.size(); x++) {
      if (insns_[x].op == ATHROW) return true;
      if (ends_flow(insns_[x].op) || is_branch(insns_[x].op)) return false;
    }
    return false;
  }

  // The call i, its target r.m's own code in place; false: nothing emitted.
  bool in_caller(const Insn& i, const St& pre, const std::vector<char>& post, const WjitInline& r) {
    if (!m_.callee || r.m == 0 || root_->refused_.count(r.m)) return false;
    size_t mark = body_.b.size();
    uint32_t res = 0;
    if (pure_) {
      u8(op::block); u8(op::void_);
      int level = base_ + open_ + nest_ + 1;
      if (!callee(i, pre, r, level, fail_level_, level, res)) { body_.b.resize(mark); return false; }
      u8(op::end);
      if (i.push) { get(res); write(post, (int) post.size() - 1); }
      return true;
    }
    site_bytes_ = 0;
    for (int k = 0; k < 3; k++) { u8(op::block); u8(op::void_); }  // 1 the end, 2 returned, 3 the real call
    if (!callee(i, pre, r, 3, 3, 2, res)) { body_.b.resize(mark); return false; }
    inlined_bytes_ += site_bytes_;
    u8(op::end);
    nest_ += 2;
    invoke(i, pre, post, r);
    nest_ -= 2;
    u8(op::br); body_.u32(1);
    u8(op::end);
    if (i.push) { get(res); write(post, (int) post.size() - 1); }
    u8(op::end);
    return true;
  }
  bool callee(const Insn& i, const St& pre, const WjitInline& r, int base, int fail, int done, uint32_t& res) {
    std::shared_ptr<MethodIn> in = m_.callee(r.m);
    if (!in) { root_->refused_.insert(r.m); return false; }
    Translator& root = *root_;
    if (depth_ >= max_depth || root.site_bytes_ + in->code_length > max_site_bytes || root.inlined_bytes_ + root.site_bytes_ > max_inlined_bytes) {
      root.over_budget_ = true;
      return false;
    }
    root.site_bytes_ += in->code_length;
    bool over = root.over_budget_;
    root.over_budget_ = false;
    Translator sub(*in);
    sub.pure_ = true;
    sub.root_ = root_;
    sub.depth_ = depth_ + 1;
    sub.base_ = base; sub.fail_level_ = fail; sub.done_level_ = done;
    sub.ta_ = ta_; sub.ti_ = ti_; sub.tw_ = tw_; sub.tk_ = tk_; sub.r_ = r_;
    std::string why;
    bool ok = in->handlers.empty() && sub.decode(why) && sub.signature(why) && sub.args_ == i.pops &&
              (sub.ret_ == 'V' ? 0 : sub.ret_) == i.push && ((r.a & 1) == 0 || i.op == INVOKESTATIC || m_.layout.klass >= 0) &&
              sub.infer(why);
    if (ok) {
      sub.result_ = i.push ? sub.pooled(3, 0, i.push) : 0;
      int at = (int) (pre.stack.size() - i.pops.size()), n = 0;
      for (size_t j = 0; j < i.pops.size(); j++) {
        read(pre.stack, at + (int) j); set(sub.local(n, i.pops[j]));
        n += size_of(i.pops[j]);
      }
      if (i.op != INVOKESTATIC) {
        get(sub.local(0, 'A')); u8(op::i32_eqz); u8(op::br_if); body_.u32((uint32_t) (base - fail));
        if (r.a & 1) {  // the receiver's method is the expected one
          klass_of(sub.local(0, 'A')); mem(op::i32_load, 2, r.a - 1); i32c((int32_t) r.m); u8(op::i32_ne);
          u8(op::br_if); body_.u32((uint32_t) (base - fail));
        }
      }
      ok = sub.pure();
    }
    if (!ok && !root.over_budget_) root.refused_.insert(r.m);
    root.over_budget_ = root.over_budget_ || over;
    if (!ok) return false;
    body_.bytes(sub.body_);
    res = sub.result_;
    return true;
  }
  // A callee's code: forward branches only, as blocks that end at their targets.
  bool pure() {
    std::set<int> to;
    for (const Insn& i : insns_) {
      if (!pre_.count(i.bci)) continue;
      for (int t : targets(i)) { if (t <= i.bci) return false; to.insert(t); }
    }
    open_ = (int) to.size();
    int level = base_ + open_;
    for (int t : to) { level_of_[t] = level--; u8(op::block); u8(op::void_); }
    for (const Insn& i : insns_) {
      if (to.count(i.bci)) { u8(op::end); open_--; if (reached_.count(i.bci)) live_ = true; }
      if (!live_ || !pre_.count(i.bci)) continue;
      if (!pure_insn(i) || refuse_ || nest_ != 0) return false;
    }
    u8(op::unreachable);
    return returned_;
  }
  bool pure_insn(const Insn& i) {
    const St& pre = pre_.at(i.bci);
    auto cold = [&] { fail(); live_ = false; return true; };
    auto stop = [&] { return throws(i) ? cold() : false; };
    WjitInline r{};
    auto resolved = [&] { return m_.resolved && m_.resolved(i.bci, r) ? r.kind : 0; };
    std::string why;
    uint8_t o = i.op;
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
      case RETURN: br_level(done_level_); live_ = false; returned_ = true; return true;
      // What writes, allocates or locks.
      case IASTORE: case LASTORE: case FASTORE: case DASTORE: case AASTORE: case BASTORE: case CASTORE: case SASTORE:
      case NEWARRAY: case ANEWARRAY: case MULTIANEWARRAY: case MONITORENTER: case MONITOREXIT: return stop();
      case NEW: case PUTFIELD: case PUTSTATIC: case INVOKEINTERFACE: case INVOKEDYNAMIC:
        return resolved() == WJIT_COLD ? cold() : stop();
      case GETFIELD:
        if (i.foff >= 0) return insn(i, why);
        return resolved() == WJIT_COLD ? cold() : stop();
      case GETSTATIC: {
        int k = resolved();
        return k == WJIT_STATIC ? insn(i, why) : k == WJIT_COLD ? cold() : stop();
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
        return k == WJIT_CLASS && (o == CHECKCAST || r.c) ? insn(i, why) : stop();
      }
      case INVOKEVIRTUAL: case INVOKESPECIAL: case INVOKESTATIC: {
        int k = resolved();
        if (k == 0) return stop();
        if (k == WJIT_COLD) return cold();
        if (k != WJIT_CALL) return insn(i, why);
        St after = pre;
        if (!effect(i, after, why)) return false;
        return in_caller(i, pre, after.stack, r) ? true : stop();
      }
      default: return insn(i, why);
    }
  }

// Part of bytecode_jit.cpp's Translator (included in the class): calls, and small callees in their caller's code.

  // A call whose target is known: target as WjitInline's a; the arguments are the stack's last `taken`.
  void invoke(const Insn& i, const St& pre, const std::vector<char>& post, uint32_t target) {
    if (pure_) { leave(); return; }
    size_t base = pre.stack.size() - i.pops.size();
    spill(pre.stack, base);
    get(P_FRAME); i32c(i.bci); i32c((int32_t) target);
    if (i.op == INVOKESTATIC) i32c(1); else read(pre.stack, (int) base);
    tos(pre.stack); call(m_.invoke); set(r_);
    unwound(R_INVOKE, i.bci, pre.locals, pre.stack, base, post);
    get(r_); u8(op::i32_eqz); open_if(); exc(i.bci); close();
    reload(post, base);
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
  // Whether the stack's word idx at i is `this`: pushed by an aload_0 since which no path joined, never stored to.
  bool is_this(const Insn& i, int idx) const {
    if (!pure_ || m_.is_static || idx < 0) return false;
    for (const Insn& x : insns_) if (x.op == ASTORE && x.a == 0) return false;
    for (size_t x = at_.at(i.bci); x-- > 0;) {
      const Insn& q = insns_[x];
      if (!pre_.count(q.bci) || level_of_.count(insns_[x + 1].bci) || ends_flow(q.op)) return false;
      if ((int) pre_.at(q.bci).stack.size() <= idx) return q.op == ALOAD && q.a == 0;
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
  struct Mark { size_t code, locals; };
  Mark mark() const { return {body_.b.size(), root_->locals_.size()}; }
  bool give_up(const Mark& m) {
    body_.b.resize(m.code);
    root_->locals_.resize(m.locals);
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
    u8(op::end);
    nest_ += 2;
    invoke(i, pre, post, r.a);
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
    sub.dirty_ = dirty_;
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
        bool known = is_this(i, at);
        if (dirty_ && (!known || (r.a & 1))) return false;
        if (!known) { get(sub.local(0, 'A')); u8(op::i32_eqz); u8(op::br_if); body_.u32((uint32_t) (base - fail)); }
        if (r.a & 1) {  // the receiver's method is the expected one
          klass_of(sub.local(0, 'A')); mem(op::i32_load, 2, r.a - 1); i32c((int32_t) r.m); u8(op::i32_ne);
          u8(op::br_if); body_.u32((uint32_t) (base - fail));
        }
      }
      ok = sub.pure();
    }
    if (!ok && !root.over_budget_ && !dirty_) root.refused_.insert(r.m);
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
      for (int t : targets(i)) { if (t <= i.bci) return false; to.insert(t); }
    }
    open_ = (int) to.size();
    int level = base_ + open_;
    for (int t : to) { level_of_[t] = level--; u8(op::block); u8(op::void_); }
    for (const Insn& i : insns_) {
      if (to.count(i.bci)) { u8(op::end); open_--;
        if (reached_.count(i.bci)) { dirty_ = (live_ && dirty_) || dirty_at_.count(i.bci); live_ = true; }
      }
      if (!live_ || !pre_.count(i.bci)) continue;
      if (!pure_insn(i) || refuse_ || nest_ != 0) return false;
      if (dirty_) for (int t : targets(i)) dirty_at_.insert(t);
    }
    u8(op::unreachable);
    return returned_;
  }
  // An intrinsic with an effect others see.
  static bool writes(const WjitInline& r) {
    return r.b == WJIT_I_STORE || (r.b >= WJIT_I_CAS && r.b <= WJIT_I_GET_SET) || r.b == WJIT_I_PUT_CHAR ||
           (r.b == WJIT_I_LEAF && (r.d & WJIT_LEAF_WRITES));
  }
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
      case RETURN: dirty_end_ = dirty_end_ || dirty_; br_level(done_level_); live_ = false; returned_ = true; return true;
      case IASTORE: case LASTORE: case FASTORE: case DASTORE: case AASTORE: case BASTORE: case CASTORE: case SASTORE: return store();
      case PUTFIELD: case PUTSTATIC: {
        int k = o == PUTFIELD && i.foff >= 0 ? WJIT_STATIC : resolved();
        if (k == WJIT_COLD) return cold();
        if (k != WJIT_STATIC && k != WJIT_VOLATILE) return stop();
        receiver_ = o == PUTFIELD && is_this(i, (int) pre.stack.size() - 2);
        bool ok = store();
        receiver_ = false;
        return ok;
      }
      // What allocates or locks.
      case NEWARRAY: case ANEWARRAY: case MULTIANEWARRAY: case MONITORENTER: case MONITOREXIT: return stop();
      case NEW: case INVOKEINTERFACE: case INVOKEDYNAMIC:
        return resolved() == WJIT_COLD ? cold() : stop();
      case GETFIELD:
        if (i.foff >= 0) {
          receiver_ = is_this(i, (int) pre.stack.size() - 1);
          bool ok = insn(i, why);
          receiver_ = false;
          return ok;
        }
        return resolved() == WJIT_COLD ? cold() : r.kind == WJIT_VOLATILE ? insn(i, why) : stop();
      case GETSTATIC: {
        int k = resolved();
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
      case INVOKEVIRTUAL: case INVOKESPECIAL: case INVOKESTATIC: {
        int k = resolved();
        if (k == 0) return stop();
        if (k == WJIT_COLD) return cold();
        if (k == WJIT_INTRINSIC && writes(r)) return store();
        if (k != WJIT_CALL) return insn(i, why);
        St after = pre;
        if (!effect(i, after, why)) return false;
        return in_caller(i, pre, after.stack, r) ? true : stop();
      }
      default: return insn(i, why);
    }
  }

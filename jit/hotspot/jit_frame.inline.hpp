// Part of jit_zero.cpp (included there, once): a compiled method's frame (jit_enter), and running it (jit_run).

static const int jit_header_words = 2 + (int) (align_up(sizeof(BytecodeInterpreter), wordSize) >> LogBytesPerWord);

static NOINLINE bool jit_enter_slow(AotFrame& f, Method* m, JavaThread* thread) { return aot_enter(f, m, thread); }
static NOINLINE bool jit_add_monitors(AotFrame& f, int count) { return aot_add_monitors(f, count); }

// aot_enter_k's frame, from what the entry holds, in one pass.
static inline bool jit_enter(JitFrame& jf, Method* m, JitEntry* e, JavaThread* thread) {
  AotFrame& f = jf.f;
  jf.code = e->code;
  ZeroStack* stack = thread->zero_stack();
  if (stack->available_words() < e->all_words || stack->abi_stack_available(thread) < 0) return jit_enter_slow(f, m, thread);
  intptr_t* sp = stack->sp();
  for (int i = e->extra_locals; i > 0; i--) *--sp = 0;
  intptr_t* locals = sp + (e->max_locals - 1);
  *--sp = 0;                            // next_frame, filled in by push_zero_frame
  ZeroFrame* frame = (ZeroFrame*) sp;
  *--sp = 2;                            // ZeroFrame::INTERPRETER_FRAME
  sp -= jit_header_words - 2;
  interpreterState istate = (interpreterState) sp;
  istate->set_locals(locals);
  istate->set_method(m);
  istate->set_mirror(*e->mirror);
  istate->set_self_link(istate);
  istate->set_prev_link(nullptr);
  istate->set_thread(thread);
  istate->set_bcp(e->code);
  istate->set_constants(e->cache);
  istate->set_msg(BytecodeInterpreter::method_entry);
  istate->set_oop_temp(nullptr);
  istate->set_callee(nullptr);
  istate->set_monitor_base((BasicObjectLock*) sp);
  istate->set_stack_base(sp);
  istate->set_stack(sp - 1);
  sp -= e->stack_words;
  istate->set_stack_limit(sp - 1);
  stack->set_sp(sp);
  thread->push_zero_frame(frame);
  f.thread = thread; f.stack = stack; f.method = m; f.max_locals = e->max_locals;
  f.istate = istate;
  f.locals = locals;
  return true;
}

static inline int jit_run(Method* m, JitEntry* e, JavaThread* thread) {
  jit_catch_up();
  JitFrame jf;
  jf.bailed = 0;
  jf.resume_site = 0;
  AotFrame& f = jf.f;
  if (!jit_enter(jf, m, e, thread)) return 0;
  if (e->monitors > 0 && !jit_add_monitors(f, e->monitors)) return aot_return_exception(f);
  jlong r = e->fn(&f, f.locals, &thread->poll_data()->_polling_word, f.istate->stack_base(), &jit_async.state);
  if (jf.bailed) return 0;  // the interpreter finished the method
  if (e->monitors > 0) jit_release_left(f);
  aot_leave(f);
  if (thread->has_pending_exception()) return 0;
  // The result where the arguments were (aot_return_*, the type known).
  ZeroStack* stack = f.stack;
  switch (e->ret) {
    case 'V': return 0;
    case 'Z': stack->push((intptr_t) ((jint) r & 1)); return 0;
    case 'B': stack->push((intptr_t) (jbyte) r); return 0;
    case 'C': stack->push((intptr_t) (jchar) r); return 0;
    case 'S': stack->push((intptr_t) (jshort) r); return 0;
    case 'J': case 'D': stack->alloc(2 * wordSize); memcpy(stack->sp(), &r, 8); return 0;
    default: stack->push((intptr_t) (jint) r); return 0;  // I, F (its bits), a reference
  }
}
